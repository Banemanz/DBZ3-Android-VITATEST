#include "vita_recomp/xma_pcm.hpp"
#include <array>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <random>
using namespace vita_recomp;
int main(){
    std::mt19937 random(592026);
    std::array<float,513> l{},r{};
    std::array<uint8_t,513*4> want{},got{};
    unsigned samples=0;
    for(int mode:{FE_TONEAREST,FE_DOWNWARD,FE_UPWARD,FE_TOWARDZERO}){
        assert(!std::fesetround(mode));
        for(unsigned iter=0;iter<100;++iter){
            for(auto* plane:{&l,&r})for(auto& f:*plane){
                if(iter%2){f=(float(int32_t(random()%65535)-32767)+.5f)/32767.f;}
                else {uint32_t bits=random();std::memcpy(&f,&bits,4);}
            }
            for(unsigned ch:{1u,2u}){
                for(unsigned i=0;i<l.size();++i)for(unsigned k=0;k<ch;++k){
                    float f=(k?r:l)[i];if(!std::isfinite(f))f=0;
                    uint16_t q=uint16_t(int16_t(std::lrint(std::clamp(f,-1.f,1.f)*32767.f)));
                    want[2*(i*ch+k)]=uint8_t(q>>8);want[2*(i*ch+k)+1]=uint8_t(q);
                }
                xma_interleave_pcm(l.data(),r.data(),got.data(),l.size(),ch);
                assert(!std::memcmp(got.data(),want.data(),l.size()*ch*2));
                samples+=l.size()*ch;
            }
        }
    }
    std::fesetround(FE_TONEAREST);
    std::printf("XMA PCM %u scalar/NEON-order samples match all rounding modes\n",samples);
}
