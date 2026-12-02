#include "vita_recomp/movie_pixels.hpp"
#include "vita_recomp/movie_pipeline.hpp"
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
    uint64_t packed=0;
    for(unsigned n=0;n<512;++n){
        unsigned w=32*(1+rng()%20),h=2*(1+rng()%80),ys=w+9,cs=w/2+3;
        std::vector<uint8_t> y(ys*h),u(cs*h/2),v(cs*h/2),out(size_t(w)*h*3/2+32,0xcd);
        for(auto* a:{&y,&u,&v})for(auto& x:*a)x=uint8_t(rng());
        VitaMovieFrame f{};f.kind=1;f.width=w;f.height=h;
        f.plane[0]=y.data();f.plane[1]=u.data();f.plane[2]=v.data();
        f.stride[0]=ys;f.stride[1]=f.stride[2]=cs;
        auto bytes=nv12_bytes(f);assert(bytes==size_t(w)*h*3/2&&pack_nv12(f,out.data(),out.size()));
        for(unsigned j=0;j<h;++j)for(unsigned i=0;i<w;++i)assert(out[j*w+i]==y[j*ys+i]);
        for(unsigned j=0;j<h/2;++j)for(unsigned i=0;i<w/2;++i){
            assert(out[w*h+j*w+2*i]==u[j*cs+i]&&out[w*h+j*w+2*i+1]==v[j*cs+i]);
        }
        for(size_t i=bytes;i<out.size();++i)assert(out[i]==0xcd);
        assert(!pack_nv12(f,out.data(),bytes-1));f.full_range=1;assert(!nv12_bytes(f));packed+=bytes;
    }
    int16_t left[5]{-32768,222,-3,32767,0},right[5]{7,8,9,10,11},pcm[10]{};
    VitaMovieFrame a{};a.kind=2;a.samples=5;a.rate=32000;a.channels=2;
    a.plane[0]=reinterpret_cast<const uint8_t*>(left);a.plane[1]=reinterpret_cast<const uint8_t*>(right);a.stride[0]=a.stride[1]=2;
    assert(movie_pcm_stereo(a,1,4,pcm));for(unsigned i=0;i<4;++i)assert(pcm[2*i]==left[i+1]&&pcm[2*i+1]==right[i+1]);
    a.channels=1;assert(movie_pcm_stereo(a,0,5,pcm));for(unsigned i=0;i<5;++i)assert(pcm[2*i]==left[i]&&pcm[2*i+1]==left[i]);
    a.rate=44184;assert(!movie_pcm_stereo(a,0,1,pcm));
    MovieTimeline t;assert(t.relative(500000,0,0)==0&&t.relative(533333,0,33333)==33333&&
        t.relative(INT64_MIN,33333,33333)==66666&&t.relative(90000000,66666,33333)==99999);
    std::printf("MOVIE NV12: 512 padded fixtures %llu bytes; PCM and timeline PASS\n",(unsigned long long)packed);
    std::printf("MOVIE PIXELS: 2048 odd/padded/range fixtures, %llu exact pixels PASS\n",(unsigned long long)cases);
}
