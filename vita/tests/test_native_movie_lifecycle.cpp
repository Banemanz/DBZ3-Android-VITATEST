#include "vita_recomp/native_movie_lifecycle.hpp"
#include <cassert>
#include <cstdio>
using vita_recomp::NativeMovieLifecycle;
int main(){
    unsigned checks=0;for(unsigned i=0;i<1024;++i){
        NativeMovieLifecycle x;uint32_t owner=0x10000+i*4;
        assert(!x.admit(1,owner,1,~0u,"opening.sfd"));
        assert(!x.admit(0,owner,2,~0u,"opening.sfd"));
        assert(!x.admit(0,owner,1,0,"opening.sfd"));
        assert(!x.admit(0,owner,1,~0u,"../opening.sfd"));
        assert(!x.admit(0,owner,1,~0u,"game:/us/ending.sfd"));
        assert(x.admit(0,owner,1,~0u,"GAME:\\US\\OPENING.SFD"));
        assert(!x.completed(owner));x.finish(owner,false);assert(!x.completed(owner));
        x.finish(owner,true);assert(x.completed(owner)&&!x.completed(owner+4));
        x.clear();assert(!x.completed(owner));
        ++checks;
    }std::printf("%u native movie wrapper lifecycle cases PASS\n",checks);
}
