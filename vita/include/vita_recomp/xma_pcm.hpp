#pragma once
#include <algorithm>
#include <cfenv>
#include <cmath>
#include <cstdint>
#if defined(VITA_RECOMP_TEST_NEON)
#define SIMDE_ENABLE_NATIVE_ALIASES
#include <simde/arm/neon.h>
#elif defined(__ARM_NEON)
#include <arm_neon.h>
#endif
namespace vita_recomp {
// Original decoder used lrint (current FP rounding mode), not lround.
// Preserve the rounding mode on non-nearest hosts and never change guest
// FPSCR. ARMv7 NEON rounds via truncation plus an exact ties-even correction.
inline void xma_interleave_pcm(const float* left,const float* right,uint8_t* out,
                               unsigned frames,unsigned channels){
    unsigned i=0;
#if defined(__ARM_NEON) || defined(VITA_RECOMP_TEST_NEON)
    if(std::fegetround()==FE_TONEAREST){
        const auto quant=[](const float* src){
            auto f=vld1q_f32(src);
            auto bits=vreinterpretq_u32_f32(f);
            auto exp=vdupq_n_u32(0x7f800000);
            auto bad=vceqq_u32(vandq_u32(bits,exp),exp);
            f=vreinterpretq_f32_u32(vbicq_u32(bits,bad));
            f=vmulq_n_f32(vmaxq_f32(vdupq_n_f32(-1.f),vminq_f32(vdupq_n_f32(1.f),f)),32767.f);
            auto n=vcvtq_s32_f32(f);
            auto fraction=vabsq_f32(vsubq_f32(f,vcvtq_f32_s32(n)));
            auto half=vdupq_n_f32(.5f);
            auto odd=vtstq_u32(vreinterpretq_u32_s32(n),vdupq_n_u32(1));
            auto step=vorrq_u32(vcgtq_f32(fraction,half),vandq_u32(vceqq_f32(fraction,half),odd));
            auto direction=vbslq_s32(vcgtq_f32(f,vdupq_n_f32(0)),vdupq_n_s32(1),vdupq_n_s32(-1));
            return vmovn_s32(vaddq_s32(n,vreinterpretq_s32_u32(vandq_u32(step,vreinterpretq_u32_s32(direction)))));
        };
        for(;i+4<=frames;i+=4){
            auto l=quant(left+i);
            if(channels==2){
                auto z=vzip_s16(l,quant(right+i));
                vst1q_u8(out+4*i,vrev16q_u8(vreinterpretq_u8_s16(vcombine_s16(z.val[0],z.val[1]))));
            }else vst1_u8(out+2*i,vrev16_u8(vreinterpret_u8_s16(l)));
        }
    }
#endif
    for(;i<frames;++i)for(unsigned ch=0;ch<channels;++ch){
        float f=(ch?right:left)[i];
        if(!std::isfinite(f))f=0.f;
        auto s=uint16_t(int16_t(std::lrint(std::clamp(f,-1.f,1.f)*32767.f)));
        unsigned at=(i*channels+ch)*2;
        out[at]=uint8_t(s>>8);out[at+1]=uint8_t(s);
    }
}
}
