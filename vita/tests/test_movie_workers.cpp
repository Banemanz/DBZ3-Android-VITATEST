#include "vita_recomp/movie_codec.hpp"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <stdexcept>
namespace {
void check(bool x,const char* msg){if(!x)throw std::runtime_error(msg);}
using Movie=std::unique_ptr<void,decltype(&vita_movie_close)>;
}
int main(int argc,char** argv){
    if(argc!=2)return 1;
    Movie one(vita_movie_open_workers(argv[1],1),vita_movie_close),two(vita_movie_open_workers(argv[1],2),vita_movie_close);
    check(one&&two,"native decoder open");
    unsigned pictures=0,audio=0;size_t bytes=0;
    for(;;){
        VitaMovieFrame a{},b{};auto r=vita_movie_next(one.get(),&a),s=vita_movie_next(two.get(),&b);
        check(r==s&&r>=0,"native decoder drain order");if(!r)break;
        check(a.kind==b.kind&&a.width==b.width&&a.height==b.height&&a.pts_us==b.pts_us&&a.duration_us==b.duration_us&&
              a.full_range==b.full_range&&a.samples==b.samples&&a.rate==b.rate&&a.channels==b.channels,"threaded frame metadata");
        if(a.kind==1){
            for(unsigned plane=0;plane<3;++plane){
                auto w=plane?(a.width+1)/2:a.width,h=plane?(a.height+1)/2:a.height;
                for(unsigned y=0;y<h;++y){
                    check(!std::memcmp(a.plane[plane]+size_t(y)*a.stride[plane],b.plane[plane]+size_t(y)*b.stride[plane],w),"threaded YUV pixels");
                    bytes+=w;
                }
            }
            ++pictures;
        }else{
            for(unsigned c=0;c<a.channels;++c){check(!std::memcmp(a.plane[c],b.plane[c],a.samples*2),"threaded PCM");bytes+=a.samples*2;}
            ++audio;
        }
    }
    check(pictures>0,"native decoded pictures");
    using Clock=std::chrono::steady_clock;
    auto bench=[&](unsigned count){
        auto start=Clock::now();Movie m(vita_movie_open_workers(argv[1],count),vita_movie_close);
        check(bool(m),"benchmark open"); VitaMovieFrame f{};unsigned n=0;int r;
        while((r=vita_movie_next(m.get(),&f))>0)n+=f.kind==1;
        check(!r&&n==pictures,"benchmark drain");
        return std::chrono::duration<double,std::milli>(Clock::now()-start).count();
    };
    auto sec1=bench(1),sec2=bench(2);
    std::printf("M77 native MPEG slice parity: %u pictures, %u audio frames, %zu compared bytes, 1 worker %.2f ms / 2 workers %.2f ms (Linux only)\n",pictures,audio,bytes,sec1,sec2);
}
