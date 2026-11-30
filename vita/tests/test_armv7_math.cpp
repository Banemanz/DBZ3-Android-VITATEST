#include <cfenv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
extern "C" float vita_test_roundevenf(float) noexcept;
int main(){
    // Compare against the independent C rounding operation with nearest-even
    // mode, including signed zero, normal/subnormal values, ties, infinities.
    if(std::fesetround(FE_TONEAREST))return 1;
    uint32_t rng=0x12345;
    unsigned checked=0;
    auto test=[&](float input){
        const float expected=std::nearbyintf(input);
        const float actual=vita_test_roundevenf(input);
        if(std::isnan(expected)?!std::isnan(actual):
           (expected!=actual||std::signbit(expected)!=std::signbit(actual)))
            return false;
        ++checked;return true;
    };
    for(int n=-4096;n<=4096;++n)if(!test(n+.5f)||!test(n+.25f)||!test(n+.75f))return 2;
    for(unsigned i=0;i<100000;++i){
        rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;
        float value;std::memcpy(&value,&rng,sizeof(value));
        if(!test(value))return 3;
    }
    if(!test(-0.f)||!test(0.f)||!test(std::numeric_limits<float>::infinity())||
       !test(-std::numeric_limits<float>::infinity())||!test(std::numeric_limits<float>::quiet_NaN()))return 4;
    if(std::fesetround(FE_DOWNWARD)||vita_test_roundevenf(1.5f)!=2.f||
       vita_test_roundevenf(-2.5f)!=-2.f||std::fesetround(FE_TONEAREST))return 5;
    std::printf("ARMV7 MATH: %u nearest-even cases passed (plus non-default rounding mode)\n",checked);
}
