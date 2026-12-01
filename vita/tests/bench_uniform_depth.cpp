#include "vita_recomp/edram.hpp"
#include <chrono>
#include <cstdio>
using namespace vita_recomp::render;
int main(){
 const TargetSpec t{0,512,640,640,480,0};
 ReferenceTargetRenderer r(true);
 r.prepare_native(t,false);
 uint64_t sum=0;
 auto bench=[&](const char* name,unsigned n,auto fn){
  const auto start=std::chrono::steady_clock::now();
  for(unsigned i=0;i<n;++i)sum+=fn(i);
  auto us=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count();
  std::printf("%s: %lld us (%u iterations), checksum=%llu\n",name,(long long)us,n,(unsigned long long)sum);};
 const auto full=Scissor{0,0,t.width,t.height};
 r.clear_region(t,full,0xff123456,std::make_pair(.25f,uint8_t(0x5a)));
 bench("uniform depth clear and resolve",80,[&](unsigned i){
  r.clear_depth(t,.25f,0x5a);
  auto a=r.resolve_samples(t,0,true);return a->rgba[(i*3011)%a->rgba.size()];});
 auto f=clear_frame(0xff000000);
 f.draws.front().color_mask=0;f.draws.front().depth_write=true;
 for(auto& v:f.vertices)v.z=.25f;
 bench("uniform native depth metadata and resolve",80,[&](unsigned i){
  r.defer_metadata(t,f);
  auto a=r.resolve_samples(t,0,true);return a->rgba[(i*3011)%a->rgba.size()];});
 bench("uniform tile archive and exact rebind",24,[&](unsigned i){
  r.clear_region(t,full,0xff123456,std::make_pair(.25f,uint8_t(0x5a)));
  r.discard(t);r.restore_edram_target(t);
  auto a=r.resolve_samples(t,0,true);return a->rgba[(i*3011)%a->rgba.size()];});
}
