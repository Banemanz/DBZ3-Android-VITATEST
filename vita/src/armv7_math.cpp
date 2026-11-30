// Vita newlib does not provide C23 roundevenf. PowerPC translation requires
// rounding to nearest integer with ties to even, regardless of FPSCR mode.
#include <cstdint>
#include <cstring>
extern "C" float roundevenf(float value) noexcept {
    uint32_t bits;
    std::memcpy(&bits,&value,sizeof(bits));
    const uint32_t sign=bits&0x80000000u;
    uint32_t magnitude=bits&0x7fffffffu;
    if(magnitude>=0x4b000000u) {
        // Already integral, infinity, or NaN. Quiet signaling NaNs.
        if(magnitude>0x7f800000u) return value+value;
        return value;
    }
    if(magnitude<=0x3f000000u) magnitude=0;
    else if(magnitude<0x3f800000u) magnitude=0x3f800000u;
    else {
        const unsigned exponent=(magnitude>>23)-127;
        const uint32_t unit=1u<<(23-exponent),mask=unit-1,half=unit>>1;
        const uint32_t fraction=magnitude&mask;
        magnitude&=~mask;
        if(fraction>half||(fraction==half&&(magnitude&unit))) magnitude+=unit;
    }
    bits=sign|magnitude;
    std::memcpy(&value,&bits,sizeof(value));
    return value;
}
