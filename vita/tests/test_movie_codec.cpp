#include "vita_recomp/movie_codec.hpp"
#include "vita_recomp/movie_pixels.hpp"
#include <cstdlib>
#include <fstream>
#include <cstdio>
#include <cstdint>
#include <stdexcept>
// Independent generic synthetic MPEG-PS input; no title assets.
int main(int argc,char** argv){
    if(argc!=2&&argc!=3)return 1;
    const bool mixed=argc==3;
    // Odd dimensions, row padding, range conversion and letterboxing.
    uint8_t luma[9]{16,235,81,16,235,81,16,235,81},chroma[4]{128,128,128,128};
    VitaMovieFrame known{};known.kind=1;known.width=3;known.height=3;
    known.plane[0]=luma;known.plane[1]=known.plane[2]=chroma;
    known.stride[0]=3;known.stride[1]=known.stride[2]=2;
    uint32_t rgb[8*5];std::fill_n(rgb,40,0xdeadbeefu);
    if(!vita_recomp::movie_pixels(known,rgb,8,7,5)||rgb[0]!=0xff000000||
       rgb[7]!=0xdeadbeef||rgb[1]!=0xff000000||rgb[3]!=0xffffffff||
       rgb[6]!=0xff000000)return 8;
    auto* d=vita_movie_open(argv[1]);if(!d)return 2;
    VitaMovieFrame f{};unsigned frames=0,samples=0;uint64_t hash=0,audio_hash=0;
    int status;int64_t previous=INT64_MIN;
    while((status=vita_movie_next(d,&f))>0){
        if(f.kind==2){
            if(!mixed||f.rate!=32000||f.channels!=1||!f.plane[0]||f.stride[0]!=2)return 6;
            samples+=f.samples;
            for(unsigned i=0;i<f.samples*2;++i)audio_hash=(audio_hash*33)^f.plane[0][i];
            continue;
        }
        if(f.kind!=1||f.width!=160||f.height!=120||
           (f.pts_us!=INT64_MIN&&f.pts_us<previous)||!f.plane[0]||f.stride[0]<160)return 3;
        if(f.pts_us!=INT64_MIN)previous=f.pts_us;
        ++frames;
        if(frames==15)if(const char* path=std::getenv("VITA_MOVIE_FRAME_PPM")){
            constexpr unsigned w=960,h=544;
            std::vector<uint32_t> pixels(w*h);
            if(!vita_recomp::movie_pixels(f,pixels.data(),w,w,h))return 9;
            std::ofstream out(path,std::ios::binary);out<<"P6\n"<<w<<" "<<h<<"\n255\n";
            for(auto p:pixels){const char rgb[]={char(p),char(p>>8),char(p>>16)};out.write(rgb,3);}
        }
        for(unsigned y=0;y<120;++y)for(unsigned x=0;x<160;++x)
            hash=(hash*33)^f.plane[0][y*f.stride[0]+x];
    }
    std::printf("movie=%s frames=%u samples=%u status=%d hashes=%016llx/%016llx\n",argv[1],frames,samples,status,(unsigned long long)hash,(unsigned long long)audio_hash);
    if(status||frames!=30||!hash||vita_movie_next(d,&f)!=0)return 4;
    if(mixed&&(samples!=32000||!audio_hash))return 7;
    vita_movie_close(d);
    if(vita_movie_open("/no-such-cinematic.sfd"))return 5;
    std::printf("Movie: %u decoded frames, luma hash %016llx, EOF and missing input passed\n",frames,(unsigned long long)hash);
}
