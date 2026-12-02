#include "vita_recomp/movie_install.hpp"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <cassert>
using namespace vita_recomp;
int main(int argc,char** argv){
    if(argc!=3)return 2;
    auto dir=std::string(argv[1]);
    auto expected=std::string(argv[2]);
    auto c=installed_movie(dir,"opening",false),v=installed_movie(dir,"opening",true);
    if(expected=="original")assert(c.state==MovieInstallState::original&&v.state==MovieInstallState::original);
    else if(expected=="verified")assert(c.state==MovieInstallState::cache_candidate&&v.state==MovieInstallState::cache_verified);
    else if(expected=="stale")assert(c.state==MovieInstallState::cache_candidate&&v.state==MovieInstallState::original);
    else if(expected=="missing")assert(c.state==MovieInstallState::missing&&v.state==MovieInstallState::missing);
    else return 2;
    assert(installed_movie(dir,"../opening",true).state==MovieInstallState::missing);
    std::cout<<"MOVIE CACHE "<<expected<<" PASS\n";
}
