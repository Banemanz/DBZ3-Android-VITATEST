#include "vita_recomp/movie_pixels.hpp"
#include <random>
#include <cstdio>
#include <cassert>
using namespace vita_recomp;
int main(){
    std::mt19937 rng(0x70);
    uint64_t cases=0;
    for(unsigned n=0;n<2048;++n){
        const unsigned w=1+rng()%257,h=1+rng()%81,pitch=w+3,cp=(w+1)/2+7;
        std::vector<uint8_t> y(pitch*h),u(cp*((h+1)/2)),v(u.size());
        for(auto* a:{&y,&u,&v})for(auto& x:*a)x=uint8_t(rng());
        VitaMovieFrame f{};f.kind=1;f.width=w;f.height=h;f.full_range=n&1;
        f.plane[0]=y.data();f.plane[1]=u.data();f.plane[2]=v.data();
        f.stride[0]=pitch;f.stride[1]=f.stride[2]=cp;
        unsigned dw=1+rng()%517,dh=1+rng()%192,dp=dw+5;
        std::vector<uint32_t> a(dp*dh,0xdeadbeef),b=a;
        assert(movie_pixels(f,a.data(),dp,dw,dh,false)&&movie_pixels(f,b.data(),dp,dw,dh,true)&&a==b);
        cases+=uint64_t(dw)*dh;
        for(unsigned row=0;row<dh;++row)for(unsigned x=dw;x<dp;++x)assert(b[row*dp+x]==0xdeadbeef);
    }
    std::printf("MOVIE PIXELS: 2048 odd/padded/range fixtures, %llu exact pixels PASS\n",(unsigned long long)cases);
}
