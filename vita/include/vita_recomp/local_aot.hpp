#pragma once
#include <cstdio>
#include <string>
namespace vita_recomp::render {class TargetRenderer;}
namespace vita_recomp {
#ifdef VITA_RECOMP_LOCAL_AOT
void run_local_aot(const std::string& root,const std::string& destination,render::TargetRenderer&,FILE*,bool native_opening_played=false,bool quick_intro_skip=false);
#endif
}
