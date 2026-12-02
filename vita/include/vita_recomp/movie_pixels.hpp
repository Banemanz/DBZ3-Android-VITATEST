#pragma once
#include "movie_codec.hpp"
#include <algorithm>
#include <cstddef>
#include <vector>

namespace vita_recomp {
struct MovieViewport { unsigned x,y,w,h; };
inline MovieViewport movie_viewport(unsigned sw,unsigned sh,unsigned dw,unsigned dh){
    if(!sw||!sh||!dw||!dh)return {};
    unsigned w=dw,h=dh;
    if(uint64_t(sw)*dh>uint64_t(sh)*dw)h=std::max(1u,unsigned(uint64_t(dw)*sh/sw));
    else w=std::max(1u,unsigned(uint64_t(dh)*sw/sh));
    return {(dw-w)/2,(dh-h)/2,w,h};
}
// BT.601, nearest sampling; movie fast path does not enter the GPU
// guest texture/EDRAM conversion pipeline. Cache repeated scaled rows.
inline bool movie_pixels(const VitaMovieFrame& f,uint32_t* output,unsigned pitch,unsigned dw,unsigned dh){
    if(f.kind!=1||!output||pitch<dw||!dw||!dh||dw>1920||dh>1088||
       !f.width||!f.height||f.width>1920||f.height>1088)return false;
    for(unsigned p=0;p<3;++p)
        if(!f.plane[p]||f.stride[p]<int32_t(p?(f.width+1)/2:f.width))return false;
    auto v=movie_viewport(f.width,f.height,dw,dh);
    std::vector<unsigned> src(v.w);
    for(unsigned x=0;x<v.w;++x)src[x]=unsigned(uint64_t(x)*f.width/v.w);
    auto clamp=[](int v){return uint32_t(std::clamp(v,0,255));};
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
        uint32_t pixel=0;unsigned lastx=~0u;
        for(unsigned x=0;x<v.w;++x){
            unsigned sx=src[x];
            if(sx!=lastx){
                lastx=sx;int u=int(uu[sx/2])-128,q=int(vv[sx/2])-128;
                int l=f.full_range?256*int(yy[sx]):298*(int(yy[sx])-16);
                const auto r=clamp((l+(f.full_range?359:409)*q+128)>>8);
                const auto g=clamp((l-(f.full_range?88:100)*u-(f.full_range?183:208)*q+128)>>8);
                const auto b=clamp((l+(f.full_range?454:516)*u+128)>>8);
                pixel=0xff000000u|(b<<16)|(g<<8)|r;
            }
            row[v.x+x]=pixel;
        }
    }
    return true;
}
}
