#include "vita_recomp/bridge.hpp"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <memory>
#include <random>
#include <stdexcept>
using namespace vita_recomp;
namespace {
struct Context{uint32_t count=0;};
using Exec=Execution<Context>;
void first(Context& c,uint8_t*){c.count+=1;}
void second(Context& c,uint8_t*){c.count+=2;}
void require(bool condition,const char* reason){if(!condition)throw std::runtime_error(reason);}
Exec::Function baseline(const std::vector<Exec::Mapping>& entries,uint32_t a){
    auto it=std::lower_bound(entries.begin(),entries.end(),a,[](auto const& e,uint32_t addr){return e.guest<addr;});
    return it!=entries.end()&&it->guest==a?it->host:nullptr;
}
}
int main(){
    auto exec=std::make_unique<Exec>(65536);
    std::vector<Exec::Mapping> entries;
    // A reproducible sparse 4 MiB code region, densely-populated pockets,
    // several far-away export regions, both boundary words of a root.
    for(uint32_t i=0;i<11800;++i)entries.push_back({0x82000000u+i*244u,(i&1)?first:second});
    for(uint32_t i=0;i<64;++i)entries.push_back({0x82500000u+i*4u,first});
    for(auto a:{0x1000u,0x823ffffcu,0x82800000u,0xfffffffcu})
        entries.push_back({a,second});
    std::mt19937 rng(1234);
    std::shuffle(entries.begin(),entries.end(),rng);
    require(exec->install(entries.data(),entries.size()),"install sparse dispatch");
    std::sort(entries.begin(),entries.end(),[](auto a,auto b){return a.guest<b.guest;});
    for(auto& item:entries)require(exec->lookup(item.guest)==item.host,"exact mapping");
    require(!exec->lookup(0)&&!exec->lookup(0x82000001u),"unaligned/missing");
    std::vector<uint32_t> query;query.reserve(500000);
    for(unsigned i=0;i<500000;++i){
        uint32_t a=i%2?entries[rng()%entries.size()].guest:0x82000000u+(rng()&0x3fffffu);
        query.push_back(a);
        require(exec->lookup(a)==baseline(entries,a)&&exec->cached_lookup(a)==baseline(entries,a),"lookup oracle");
    }
    Context c;exec->call(0x82000000,c);require(c.count==2,"native dispatch");
    const Exec::Mapping duplicate[]={{0x82000000,first},{0x82000000,second}};
    require(!exec->install(duplicate,2)&&exec->lookup(0x82000000)==second,"transaction rollback");
    require(!exec->cached_lookup(0x90000000),"cache missing extension");
    const Exec::Mapping extra[]={{0x90000000,first}};
    require(exec->extend(extra,1)&&exec->cached_lookup(0x90000000)==first&&exec->lookup(0x82000000)==second,"extension");
    for(auto invalid:std::array<Exec::Mapping,3>{{{0,first},{0x82000001,first},{0x82000000,nullptr}}})
        require(!exec->install(&invalid,1),"invalid mapping");
    // Timings are separate from correctness. Volatile-observed sum checks
    // prevent compiler elimination and measure the complete lookup path.
    using Clock=std::chrono::steady_clock;
    auto bench=[&](bool indexed){
        std::array<long long,7> samples{};
        size_t sum=0;
        for(auto& elapsed:samples){
            auto start=Clock::now();
            for(uint32_t address:query){
                auto result=indexed?exec->lookup(address):baseline(entries,address);
                sum+=size_t(result!=nullptr);
            }
            elapsed=std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-start).count();
        }
        std::sort(samples.begin(),samples.end());return std::make_pair(samples[3],sum);
    };
    auto old=bench(false),fast=bench(true);
    require(old.second==fast.second,"benchmark parity");
    require(exec->cached_lookup(0x82000000)==second,"cache old target");
    const Exec::Mapping replacement[]={{0x82000000,first}};
    require(exec->install(replacement,1)&&exec->cached_lookup(0x82000000)==first,"replacement invalidates cache");
    require(exec->install(nullptr,0)&&!exec->cached_lookup(0x82000000)&&!exec->cached_lookup(0x90000000),"clear");
    std::printf("Dispatch: %zu exact entries + 500000 lookup differentials; median binary=%lld us indexed=%lld us (Linux CPU, not Vita FPS)\n",
                entries.size(),old.first,fast.first);
}
