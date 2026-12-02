#pragma once
#include "movie_codec.hpp"
#include <algorithm>
#include <cstring>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif
namespace vita_recomp {
// Bounded, aligned, limited-range YUV420. Only the certified native
// descriptor layout is passed to GXM; RGB fallback remains available.
inline size_t nv12_bytes(const VitaMovieFrame& f) noexcept{
    if(f.kind!=1||f.full_range||!f.width||!f.height||f.width>1920||f.height>1088||
       (f.width&31u)||(f.height&1u))return 0;
    for(unsigned i=0;i<3;++i)if(!f.plane[i]||f.stride[i]<int32_t(i?f.width/2:f.width))return 0;
    return size_t(f.width)*f.height*3/2;
}
inline bool pack_nv12(const VitaMovieFrame& f,uint8_t* dst,size_t capacity){
    const auto bytes=nv12_bytes(f);
    if(!dst||!bytes||capacity<bytes)return false;
    for(unsigned y=0;y<f.height;++y)
        std::memcpy(dst+size_t(y)*f.width,f.plane[0]+size_t(y)*f.stride[0],f.width);
    auto* uv=dst+size_t(f.width)*f.height;
    for(unsigned y=0;y<f.height/2;++y){
        const auto* u=f.plane[1]+size_t(y)*f.stride[1];
        const auto* v=f.plane[2]+size_t(y)*f.stride[2];
        unsigned x=0;
#if defined(__ARM_NEON)
        for(;x+16<=f.width/2;x+=16){uint8x16x2_t pair{{vld1q_u8(u+x),vld1q_u8(v+x)}};vst2q_u8(uv+2*x,pair);}
#endif
        for(;x<f.width/2;++x){uv[2*x]=u[x];uv[2*x+1]=v[x];}
        uv+=f.width;
    }
    return true;
}
inline bool native_movie_audio_rate(unsigned r) noexcept{
    switch(r){case 8000:case 11025:case 12000:case 16000:case 22050:case 24000:case 32000:case 44100:case 48000:return true;default:return false;}
}
inline bool movie_pcm_stereo(const VitaMovieFrame& f,unsigned first,unsigned count,int16_t* out){
    if(f.kind!=2||!native_movie_audio_rate(f.rate)||!out||(f.channels!=1&&f.channels!=2)||
       first>f.samples||count>f.samples-first||!f.plane[0]||f.stride[0]!=2||
       (f.channels==2&&(!f.plane[1]||f.stride[1]!=2)))return false;
    for(unsigned i=0;i<count;++i){
        auto p=size_t(first+i)*2;
        std::memcpy(out+2*i,f.plane[0]+p,2);
        std::memcpy(out+2*i+1,f.plane[f.channels-1]+p,2);
    }
    return true;
}
// Relative stream timestamps with bounded discontinuities. The first
// known packet from either stream defines a single wall-clock origin.
class MovieTimeline {
    std::optional<int64_t> origin_;
public:
    int64_t relative(int64_t pts,int64_t previous,int64_t fallback){
        if(pts>=-3600000000ll&&pts<=86400000000ll){
            if(!origin_)origin_=pts;
            auto delta=std::max<int64_t>(0,pts-*origin_);
            // Reject absurd seeks/discontinuities rather than waiting minutes.
            if(delta>=previous&&delta-previous<=10000000ll)return delta;
        }
        return std::max<int64_t>(0,previous+std::clamp<int64_t>(fallback,0,1000000));
    }
};
}
