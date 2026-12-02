#include "vita_recomp/bridge.hpp"
#include "vita_recomp/repeat_cadence.hpp"
#include "vita_recomp/disc_io.hpp"
#include "vita_recomp/stack_witness.hpp"
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <stdexcept>
using namespace vita_recomp;
namespace vita_recomp {class KernelAbi {};}
namespace {
unsigned checks=0,polls=0;
void require(bool b,const char* s){++checks;if(!b)throw std::runtime_error(s);}
template<class T> void parity(GuestMemory& m,std::mt19937& rng){
    constexpr uint32_t src=0x10000,dst=0x20000;
    std::array<uint8_t,8192> original{},expected{},actual{};
    for(auto& b:original)b=uint8_t(rng());
    m.write(src,original.data(),original.size());
    for(unsigned trial=0;trial<1024;++trial){
        auto offset=(rng()%4096)/sizeof(T)*sizeof(T),to=(rng()%4096)/sizeof(T)*sizeof(T);
        unsigned requested=1+rng()%600;
        auto n=std::min({requested,unsigned((4096-offset)/sizeof(T)),unsigned((4096-to)/sizeof(T))});
        m.write(dst,original.data(),original.size());
        auto v=aot_bulk_copy<T>(m,src+offset,dst+to,requested);
        if(n<2){require(!v.count,"single iteration fallback");continue;}
        require(v.count==n,"bounded bulk length");
        require(v.last==m.load<T>(src+offset+(n-1)*sizeof(T)),"last volatile register");
        expected=original;std::memcpy(expected.data()+to,original.data()+offset,n*sizeof(T));
        m.read(dst,actual.data(),actual.size());require(actual==expected,"raw copy parity");
        T value=T((uint64_t(rng())<<32)|rng());
        unsigned fill=aot_bulk_fill<T>(m,dst+to,value,requested);
        const auto intended=std::min(requested,unsigned((4096-to)/sizeof(T)));
        require(fill==(intended>=2?intended:0),"fill boundary");
        for(unsigned i=0;i<fill;++i)require(m.load<T>(dst+to+i*sizeof(T))==value,"fill endian parity");
    }
}
void memory_test(){
    std::mt19937 rng(20261202);
    GuestMemory m(4*1024*1024);
    require(m.commit(0x10000,8192)&&m.commit(0x20000,8192),"RAM");
    parity<uint8_t>(m,rng);parity<uint16_t>(m,rng);parity<uint32_t>(m,rng);parity<uint64_t>(m,rng);
    require(m.alias(0x30000,0x10000,8192),"physical alias");
    require(!aot_bulk_copy<uint32_t>(m,0x10000,0x30004,8).count,"aliased overlap rejected");
    require(!aot_bulk_copy<uint32_t>(m,0x10000,0x10004,8).count,"direct overlap rejected");
    require(!aot_bulk_copy<uint16_t>(m,0x10001,0x20000,8).count,"unaligned rejected");
    require(aot_bulk_fill<uint32_t,4>(m,0x20000,0x12345678,16)==16,"four-word block fill");
    for(unsigned i=0;i<64;++i)require(m.load<uint32_t>(0x20000+i*4)==0x12345678,"repeated word");
    auto blk=aot_bulk_block128(m,0x10100,0x20100);
    require(blk.copied&&blk.v112==m.load<uint64_t>(0x10168)&&blk.v120==m.load<uint64_t>(0x10170)&&blk.v128==m.load<uint64_t>(0x10178),"block scratch registers");
    for(unsigned i=0;i<128;++i)require(m.load<uint8_t>(0x10100+i)==m.load<uint8_t>(0x20100+i),"block bytes");
    require(!aot_bulk_block128(m,0x10fc0,0x20100).copied,"block page boundary");
    require(m.protect(0x20000,4096,false),"protect");
    require(!aot_bulk_copy<uint32_t>(m,0x10000,0x20000,16).count&&!aot_bulk_fill<uint64_t>(m,0x20000,1,16),"protection fallback");
    require(!aot_bulk_copy<uint32_t>(m,0x10000,0x7fc00000,16).count,"MMIO fallback");
    require(commit_physical(m,0x1000,4096),"physical commit");
    auto pixels=std::make_shared<std::array<uint8_t,4096>>();
    require(m.defer_physical(0x1000,4096,1,pixels,[](uint8_t* d,size_t n,const void* p,uint64_t){std::memcpy(d,p,n);}),"defer");
    require(!aot_bulk_copy<uint8_t>(m,0xa0001000,0x21000,16).count&&!m.deferred_stats().materialized,"deferred not observed");
    require(!aot_bulk_fill<uint8_t>(m,0xa0001000,1,16)&&!m.deferred_stats().materialized,"deferred fill not observed");
}
void stack_test(){
    GuestMemory m(65536);require(m.commit(0x10000,4096),"stack fixture");
    GuestStack st{0x10000,4096,0x10ff0};
    m.store<uint32_t>(0x10040,0x10080);m.store<uint32_t>(0x10078,0x82001234);
    m.store<uint32_t>(0x10080,0x100c0);m.store<uint32_t>(0x100b8,0x82004568);
    m.store<uint32_t>(0x100c0,0x10080); // invalid descending frame
    auto w=stack_witness(m,st,0x10040,0x82000000,0x100000);
    require(w.count==2&&w.addresses[0]==0x82001234&&w.addresses[1]==0x82004568,"bounded backchain");
    require(!stack_witness(m,st,0x10041,0x82000000,0x100000).count,"unaligned stack");
    m.store<uint32_t>(0x10078,0x12345678);
    require(!stack_witness(m,st,0x10040,0x82000000,0x100000).count,"non-code LR rejected");
}
void benchmark(){
    GuestMemory m(65536);require(m.commit(0x10000,4096)&&m.commit(0x20000,4096),"bench pages");
    for(unsigned i=0;i<4096;++i)m.store<uint8_t>(0x10000+i,uint8_t(i+17));
    constexpr unsigned rounds=32768;
    using clock=std::chrono::steady_clock;
    auto start=clock::now();
    uint64_t checksum1=0,checksum2=0;
    for(unsigned i=0;i<rounds;++i){
        for(unsigned at=0;at<4096;at+=8)m.store<uint64_t>(0x20000+at,m.load<uint64_t>(0x10000+at));
        checksum1+=m.load<uint64_t>(0x20ff8);
    }
    auto middle=clock::now();
    for(unsigned i=0;i<rounds;++i){
        for(unsigned at=0;at<4096;at+=128){auto b=aot_bulk_block128(m,0x10000+at,0x20000+at);if(!b.copied)throw std::runtime_error("bench bulk rejection");}
        checksum2+=m.load<uint64_t>(0x20ff8);
    }
    auto end=clock::now();
    require(checksum1==checksum2,"benchmark parity");
    const auto a=std::chrono::duration<double,std::milli>(middle-start).count(),b=std::chrono::duration<double,std::milli>(end-middle).count();
    std::cout<<"BULK COPY BENCH 128 MiB scalar="<<a<<"ms native="<<b<<"ms ratio="<<a/b<<"x (Linux host only)\n";
}
void checkpoints(){
    struct Context{};auto x=std::make_unique<Execution<Context>>(0);
    KernelAbi fake;x->kernel=&fake;x->set_checkpoint([](KernelAbi&){++polls;});
    std::mt19937 rng(73);
    unsigned total=0;
    for(unsigned i=0;i<3000;++i){
        unsigned left=1+rng()%1500;
        while(left){x->checkpoint(1);auto n=x->bulk_checkpoint_budget(left);require(n&&n<=left&&n<=256,"quantum budget");x->account_bulk_checkpoints(n);total+=n;left-=n;require(polls==total/256,"checkpoint count parity");}
    }
    x->set_checkpoint(nullptr);auto last=polls;
    for(unsigned i=0;i<1000;++i)x->checkpoint();
    require(last==polls,"disabled checkpoint");
    x->set_checkpoint([](KernelAbi&){++polls;});
    for(unsigned i=0;i<255;++i)x->checkpoint();
    require(last==polls,"hot countdown");x->checkpoint();require(last+1==polls,"exact boundary");
    RepeatCadence c;require(c.needs_wait(10),"first");c.completed(1000);require(c.needs_wait(17666)&&!c.needs_wait(17667),"display boundary");require(c.needs_wait(999),"clock reset");c.completed(50000);require(c.needs_wait(50001),"new boundary");
}
void file_test(const std::filesystem::path& p){
    std::vector<uint8_t> bytes(3*262144+103);
    std::mt19937 rng(700);for(auto& b:bytes)b=uint8_t(rng());
    {std::ofstream f(p,std::ios::binary);f.write(reinterpret_cast<const char*>(bytes.data()),bytes.size());require(bool(f),"fixture output");}
    ReadOnlyDisc plain(p.string()),cache(p.string());cache.enable_read_ahead();
    std::array<uint8_t,16384> a{},b{};
    for(size_t i=0;i+16384<=bytes.size();i+=16384){plain.read(i,a.data(),a.size());cache.read(i,b.data(),b.size());require(a==b,"sequential SFD bytes");}
    auto s=cache.read_stats();require(s.hits>=40&&s.reads<=4,"cached read count");
    for(unsigned j=0;j<2048;++j){size_t at=rng()%bytes.size(),n=std::min<size_t>(1+rng()%16384,bytes.size()-at);cache.read(at,b.data(),n);require(std::equal(b.begin(),b.begin()+n,bytes.begin()+at),"random and near-EOF read");}
    bool caught=false;try{cache.read(bytes.size()-1,b.data(),2);}catch(const std::runtime_error&){caught=true;}require(caught,"EOF range guard");
    std::filesystem::remove(p);
    std::cout<<"MOVIE IO sequential physical reads="<<s.reads<<" cache hits="<<s.hits<<" misses="<<s.misses<<" versus "<<bytes.size()/16384<<" baseline requests\n";
}
}
int main(int argc,char** argv){try{require(argc==2,"fixture path");memory_test();checkpoints();stack_test();file_test(argv[1]);benchmark();std::cout<<"BULK/IO/CADENCE checks="<<checks<<" PASS\n";return 0;}catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}}
