#include "vita_recomp/fixed_flight.hpp"
#include <cassert>
#include <cstdio>
#include <random>
using namespace vita_recomp::render;
int main(){
    unsigned checked=0;
    for(unsigned x=0;x<256;++x){
        bool enabled=x&1,preserve_enabled=x&2,defer=x&4,preserve=x&8,reset=x&16,cpu=x&32,dense=x&64,legacy=x&128;
        const bool expected=enabled&&defer&&!cpu&&!dense&&!legacy&&(preserve?preserve_enabled&&!reset:true);
        assert(fixed_flight_admit(enabled,preserve_enabled,defer,preserve,reset,cpu,dense,legacy)==expected);++checked;
    }
    std::mt19937 rng(0x6700);
    for(unsigned trial=0;trial<65536;++trial){
        size_t v=rng()%80000,i=rng()%240000,stride=1+rng()%96;
        const uint64_t vb=(uint64_t(v+4)*stride+4095)/4096*4096;
        const uint64_t ib=(uint64_t(i+6)*2+4095)/4096*4096;
        const auto p=fixed_flight_sizes(v,i,stride);
        assert(bool(p)==(v<=65535&&i<=196608&&vb+ib<=fixed_flight_budget));
        if(p){
            assert(p->vertex==vb&&p->index==ib);
            auto oldv=(rng()%257)*4096,oldi=(rng()%257)*4096;
            const bool reset=fixed_flight_rebuild(*p,oldv,oldi);
            const uint64_t newv=reset?p->vertex:std::max<uint64_t>(oldv,p->vertex);
            const uint64_t newi=reset?p->index:std::max<uint64_t>(oldi,p->index);
            assert(newv+newi<=fixed_flight_budget);
        }
        ++checked;
    }
    assert(!fixed_flight_sizes(SIZE_MAX,0,60));assert(!fixed_flight_sizes(0,SIZE_MAX,60));assert(!fixed_flight_sizes(1,1,SIZE_MAX));
    // Exercise a retained half-allocation after a failed second allocation.
    assert(fixed_flight_rebuild({4096,512*1024},768*1024,0));
    std::printf("%u independent fixed flight policy cases passed\n",checked+4);
}
