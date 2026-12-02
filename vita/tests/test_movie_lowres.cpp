#include "vita_recomp/movie_codec.hpp"
#include "vita_recomp/movie_pixels.hpp"
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <chrono>
#include <vector>
using Movie=std::unique_ptr<void,decltype(&vita_movie_close)>;
void check(bool value,const char* msg){if(!value)throw std::runtime_error(msg);}
int main(int argc,char** argv){
    if(argc!=2)return 1;
    using Clock=std::chrono::steady_clock;
    unsigned reference_frames=0,reference_w=0,reference_h=0,reference_audio=0;
    std::vector<int64_t> timestamps;
    for(unsigned lowres=0;lowres<=2;++lowres){
        auto start=Clock::now();Movie m(vita_movie_open_scaled(argv[1],2,lowres),vita_movie_close);
        check(bool(m),vita_movie_last_error());VitaMovieFrame f{};unsigned n=0,audio=0,w=0,h=0;int r=0;
        while((r=vita_movie_next(m.get(),&f))>0){
            if(f.kind==2){audio+=f.samples;continue;}
            check(f.kind==1,"video");w=f.width;h=f.height;
            if(!lowres)timestamps.push_back(f.pts_us);else check(n<timestamps.size()&&timestamps[n]==f.pts_us,"PTS parity");
            if(n==0){std::vector<uint32_t> rgb(480*272);check(vita_recomp::movie_pixels(f,rgb.data(),480,480,272),"RGB scanout source");}
            ++n;
        }
        check(r==0&&n>0,"EOF");
        if(!lowres){reference_frames=n;reference_w=w;reference_h=h;reference_audio=audio;}
        else check(n==reference_frames&&w==(reference_w+(1u<<lowres)-1)/(1u<<lowres)&&h==(reference_h+(1u<<lowres)-1)/(1u<<lowres)&&audio==reference_audio,"reduced dimensions, count, audio parity");
        std::printf("M84 lowres=%u %ux%u pictures=%u audio=%u decode_ms=%.3f\n",lowres,w,h,n,audio,std::chrono::duration<double,std::milli>(Clock::now()-start).count());
    }
}
