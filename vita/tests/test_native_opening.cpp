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
    for(unsigned stop=0;stop<=8;++stop){
        NativeOpeningHandoff h(true,8);
        check(h.open("game:/us/opening.sfd",7,1000000),"retry exact opening");
        check(h.read(7,4,524288,524288),"retry read gate");
        unsigned pulses=0;
        for(unsigned i=0;i<256;++i){
            if(pulses==stop&&stop<8){h.close(7);break;}
            uint16_t b=0;bool hit=h.filter(b);
            if(hit){check(b==0x10,"retry start only");++pulses;
                b=0;check(!h.filter(b)&&b==0,"retry releases between edges");
            }else check(b==0,"retry no extra input");
        }
        check(pulses==stop&&h.pulses()==stop,"bounded retries/close");
        uint16_t b=0;check(!h.filter(b),"no pulse after close/exhaustion");
    }
    NativeOpeningHandoff manual(true,8);
    check(manual.open("game:/us/opening.sfd",5,1000000)&&manual.read(5,4,524288,524288),"manual retry gate");
    uint16_t physical=0;check(manual.filter(physical),"first request");
    physical=0x1000;check(!manual.filter(physical)&&physical==0x1000,"physical input ends retry");
    physical=0;check(!manual.filter(physical),"manual input cancels future retries");
    std::printf("M80 native opening: %u launch-state replays plus bounded retry and cancellation PASS\n",cases);
}
