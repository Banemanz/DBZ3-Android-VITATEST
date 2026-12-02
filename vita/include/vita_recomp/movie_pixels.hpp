#pragma once
#include "movie_codec.hpp"
#include <algorithm>
#include <cstddef>
#include <vector>
#if defined(VITA_RECOMP_TEST_NEON)
#include <simde/arm/neon.h>
#define MOVIE_NEON 1
#define MOVIE_INTRIN(x) simde_##x
#elif defined(__ARM_NEON)
#include <arm_neon.h>
#define MOVIE_NEON 1
#define MOVIE_INTRIN(x) x
#endif

namespace vita_recomp {
struct MovieViewport { unsigned x,y,w,h; };
inline MovieViewport movie_viewport(unsigned sw,unsigned sh,unsigned dw,unsigned dh){
    if(!sw||!sh||!dw||!dh)return {};
    unsigned w=dw,h=dh;
    if(uint64_t(sw)*dh>uint64_t(sh)*dw)h=std::max(1u,unsigned(uint64_t(dw)*sh/sw));
    else w=std::max(1u,unsigned(uint64_t(dh)*sw/sh));
    return {(dw-w)/2,(dh-h)/2,w,h};
}
// Integer BT.601 conversion. Scalar oracle and NEON use exactly the
// same signed rounding/clamping; no approximate RGB shader.
inline uint32_t movie_pixel(uint8_t y,uint8_t u,uint8_t v,bool full){
    const int cb=int(u)-128,cr=int(v)-128,l=full?256*int(y):298*(int(y)-16);
    auto clamp=[](int x){return uint32_t(std::clamp(x,0,255));};
    const auto r=clamp((l+(full?359:409)*cr+128)>>8);
    const auto g=clamp((l-(full?88:100)*cb-(full?183:208)*cr+128)>>8);
    const auto b=clamp((l+(full?454:516)*cb+128)>>8);
    return 0xff000000u|(b<<16)|(g<<8)|r;
}
inline void movie_convert_row(const uint8_t* y,const uint8_t* u,const uint8_t* v,
                             uint32_t* out,unsigned w,bool full,bool optimized=true){
    unsigned x=0;
#ifdef MOVIE_NEON
    if(optimized){
        // 8 luma samples and four interleaved duplicated chroma pairs.
        // All intermediate products fit signed 32 bits.
        for(;x+8<=w;x+=8){
            int16_t up[8],vp[8];
            for(unsigned j=0;j<8;j+=2){up[j]=up[j+1]=int(u[(x+j)/2])-128;vp[j]=vp[j+1]=int(v[(x+j)/2])-128;}
            auto ly=MOVIE_INTRIN(vreinterpretq_s16_u16)(MOVIE_INTRIN(vmovl_u8)(MOVIE_INTRIN(vld1_u8)(y+x)));
            if(!full)ly=MOVIE_INTRIN(vsubq_s16)(ly,MOVIE_INTRIN(vdupq_n_s16)(16));
            auto cb=MOVIE_INTRIN(vld1q_s16)(up),cr=MOVIE_INTRIN(vld1q_s16)(vp);
            auto convert=[&](auto l,auto a,auto b,uint32_t* dst){
                auto base=MOVIE_INTRIN(vaddq_s32)(MOVIE_INTRIN(vmull_n_s16)(l,full?256:298),MOVIE_INTRIN(vdupq_n_s32)(128));
                auto red=MOVIE_INTRIN(vmlal_n_s16)(base,b,full?359:409);
                auto green=MOVIE_INTRIN(vmlal_n_s16)(MOVIE_INTRIN(vmlal_n_s16)(base,a,full?-88:-100),b,full?-183:-208);
                auto blue=MOVIE_INTRIN(vmlal_n_s16)(base,a,full?454:516);
                auto clamp=[](auto q){
                    return MOVIE_INTRIN(vreinterpretq_u32_s32)(MOVIE_INTRIN(vminq_s32)(MOVIE_INTRIN(vmaxq_s32)(MOVIE_INTRIN(vshrq_n_s32)(q,8),MOVIE_INTRIN(vdupq_n_s32)(0)),MOVIE_INTRIN(vdupq_n_s32)(255)));
                };
                auto r=clamp(red),g=MOVIE_INTRIN(vshlq_n_u32)(clamp(green),8),c=MOVIE_INTRIN(vshlq_n_u32)(clamp(blue),16);
                MOVIE_INTRIN(vst1q_u32)(dst,MOVIE_INTRIN(vorrq_u32)(MOVIE_INTRIN(vorrq_u32)(r,g),MOVIE_INTRIN(vorrq_u32)(c,MOVIE_INTRIN(vdupq_n_u32)(0xff000000u))));
            };
            convert(MOVIE_INTRIN(vget_low_s16)(ly),MOVIE_INTRIN(vget_low_s16)(cb),MOVIE_INTRIN(vget_low_s16)(cr),out+x);
            convert(MOVIE_INTRIN(vget_high_s16)(ly),MOVIE_INTRIN(vget_high_s16)(cb),MOVIE_INTRIN(vget_high_s16)(cr),out+x+4);
        }
    }
#else
    (void)optimized;
#endif
    for(;x<w;++x)out[x]=movie_pixel(y[x],u[x/2],v[x/2],full);
}
// BT.601, nearest sampling; movie fast path does not enter the GPU
// guest texture/EDRAM conversion pipeline. Cache repeated scaled rows.
inline bool movie_pixels(const VitaMovieFrame& f,uint32_t* output,unsigned pitch,unsigned dw,unsigned dh,bool optimized=true){
    if(f.kind!=1||!output||pitch<dw||!dw||!dh||dw>1920||dh>1088||
       !f.width||!f.height||f.width>1920||f.height>1088)return false;
    for(unsigned p=0;p<3;++p)
        if(!f.plane[p]||f.stride[p]<int32_t(p?(f.width+1)/2:f.width))return false;
    auto v=movie_viewport(f.width,f.height,dw,dh);
    std::vector<unsigned> src(v.w);
    for(unsigned x=0;x<v.w;++x)src[x]=unsigned(uint64_t(x)*f.width/v.w);
    // Convert only actual source pixels, then scale by cached column
    // coordinates. Downscaling retains the sparse scalar sampling path.
    std::vector<uint32_t> converted;
    (void)optimized;
#ifdef MOVIE_NEON
    if(optimized&&v.w>=f.width)converted.resize(f.width);
#endif
    unsigned last=~0u;
    for(unsigned y=0;y<dh;++y){
        auto* row=output+size_t(y)*pitch;
        if(y<v.y||y>=v.y+v.h){std::fill_n(row,dw,0xff000000u);continue;}
        unsigned sy=unsigned(uint64_t(y-v.y)*f.height/v.h);
        if(sy==last){std::copy_n(row-pitch,dw,row);continue;}
        last=sy;
        std::fill_n(row,v.x,0xff000000u);
        std::fill(row+v.x+v.w,row+dw,0xff000000u);
        const auto* yy=f.plane[0]+size_t(sy)*f.stride[0];
        const auto* uu=f.plane[1]+size_t(sy/2)*f.stride[1];
        const auto* vv=f.plane[2]+size_t(sy/2)*f.stride[2];
        if(!converted.empty()){
            movie_convert_row(yy,uu,vv,converted.data(),f.width,f.full_range,optimized);
            for(unsigned x=0;x<v.w;++x)row[v.x+x]=converted[src[x]];
            continue;
        }
        uint32_t pixel=0;unsigned lastx=~0u;
        for(unsigned x=0;x<v.w;++x){
            unsigned sx=src[x];
            if(sx!=lastx){
                lastx=sx;pixel=movie_pixel(yy[sx],uu[sx/2],vv[sx/2],f.full_range);
            }
            row[v.x+x]=pixel;
        }
    }
    return true;
}
}

#ifdef MOVIE_NEON
#undef MOVIE_NEON
#undef MOVIE_INTRIN
#endif
