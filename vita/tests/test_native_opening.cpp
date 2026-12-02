#include "vita_recomp/native_opening.hpp"
#include <cstdio>
#include <stdexcept>
using namespace vita_recomp;
namespace {
void check(bool x,const char* why){if(!x)throw std::runtime_error(why);}
}
int main(){
    unsigned cases=0;
    for(unsigned n=0;n<1024;++n){
        NativeOpeningHandoff h(n&1);
        uint16_t b=0;
        check(!h.open("game:/us/ending.sfd",1,1000000),"unrelated movie");
        check(!h.filter(b)&&b==0,"before opening");
        const bool enabled=bool(n&1);
        check(h.open("game:/us/opening.sfd",9,1000000)==enabled,"exact opening gate");
        check(!h.read(10,4,524288,524288),"wrong handle");
        check(!h.read(9,1,131072,131072),"early");
        check(!h.read(9,4,131072,131072),"failed/short reads early");
        check(!h.filter(b),"no early input");
        check(h.read(9,4,524288,524288)==enabled,"read gate");
        b=0x1000;
        check(!h.filter(b)&&b==0x1000,"physical buttons win");
        if(n&2){
            check(h.close(9)==enabled,"close disarms");
            b=0;check(!h.filter(b),"closed cannot pulse");
        }else if(n&4){
            b=0x10;check(!h.filter(b),"physical start no synthetic");
            b=0;check(!h.filter(b),"manual start consumes");
        }else{
            b=0;check(h.filter(b)==enabled&&b==(enabled?0x10:0),"one start pulse");
            b=0;check(!h.filter(b)&&b==0,"release physical state");
        }
        check(!h.open("game:/us/opening.sfd",9,1000000),"cannot rearm");
        ++cases;
    }
    std::printf("M77 native opening: %u launch, exact path, read, close, physical input and one-pulse state replays PASS\n",cases);
}
