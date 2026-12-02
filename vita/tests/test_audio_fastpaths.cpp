#include "vita_recomp/audio_transport.hpp"
#include "vita_recomp/xma_bitcopy.hpp"
#include "vita_recomp/d3d_fence.hpp"
#include <algorithm>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <random>
using namespace vita_recomp;
namespace {
AudioTransport::Frame original(const GuestMemory& mem,uint32_t p){
    AudioTransport::Frame out{};
    auto sample=[&](unsigned ch,unsigned i){
        uint32_t bits=mem.load<uint32_t>(p+4*(ch*AudioTransport::samples+i));
        float f;std::memcpy(&f,&bits,4);
        return std::isfinite(f)?std::clamp(f,-1.f,1.f):0.f;
    };
    auto quant=[](float f){return int16_t(std::lround(std::clamp(f,-1.f,1.f)*32767.f));};
    for(unsigned i=0;i<AudioTransport::samples;++i){
        auto c=sample(2,i)*.70710678f;
        out[2*i]=quant((sample(0,i)+c+sample(4,i)*.70710678f)*.58578644f);
        out[2*i+1]=quant((sample(1,i)+c+sample(5,i)*.70710678f)*.58578644f);
    }
    return out;
}
void original_bits(uint8_t* dst,const uint8_t* src,unsigned pos,unsigned count,unsigned dst_bit){
    for(unsigned i=0;i<count;++i){
        auto b=(src[(pos+i)/8]>>(7-(pos+i)%8))&1u;
        dst[(dst_bit+i)/8]|=uint8_t(b<<(7-(dst_bit+i)%8));
    }
}
}
int main(){
    GuestMemory mem(65536);
    // Three independently committed pages; first input starts just before
    // a page boundary. This is valid but not necessarily host-contiguous.
    constexpr uint32_t base=0x20000000,p=base+4080;
    assert(mem.commit(base,4096)&&mem.commit(base+4096,4096)&&mem.commit(base+8192,4096));
    std::mt19937 rng(0x1234567);
    unsigned comparisons=0;
    for(unsigned n=0;n<512;++n){
        for(unsigned i=0;i<6*AudioTransport::samples;++i){
            uint32_t bits=rng();
            if(n&1){float f=float(int(rng()%65537)-32768)/16384.f;std::memcpy(&bits,&f,4);}
            mem.store<uint32_t>(p+4*i,bits);
        }
        assert(AudioTransport::decode(mem,p)==original(mem,p));
        comparisons+=AudioTransport::samples*2;
    }
    std::array<uint8_t,2048> source{},second{};
    for(auto& b:source)b=uint8_t(rng());
    for(auto& b:second)b=uint8_t(rng());
    for(unsigned n=0;n<20000;++n){
        std::array<uint8_t,4096> ref{},fast{};
        const unsigned pos=rng()%16384,first=rng()%(16385-pos),extra=rng()%16353;
        original_bits(ref.data(),source.data(),pos,first,0);
        original_bits(ref.data(),second.data(),32,extra,first);
        xma_copy_bits(fast.data(),source.data(),pos,first,0);
        xma_copy_bits(fast.data(),second.data(),32,extra,first);
        assert(ref==fast);
    }
    assert(!d3d_fence_pending(0,10,5)&&!d3d_fence_pending(5,10,5)&&d3d_fence_pending(6,10,5));
    assert(d3d_fence_pending(0xffffffffu,2,0xfffffffeu)&&d3d_fence_pending(1,2,0xfffffffeu)&&
           !d3d_fence_pending(0xfffffffeu,2,0xfffffffeu));
    auto dev=base,done=base+256;mem.store<uint32_t>(dev+11024,done);mem.store<uint32_t>(dev+11036,2);mem.store<uint32_t>(done,0xfffffffdu);
    auto fence=read_d3d_fence(mem,dev);assert(fence.issued==2&&fence.completed==0xfffffffdu);
    AudioTransport a;assert(a.enable_manual_output()&&a.start());
    auto h1=a.add_client(),h2=a.add_client(),h3=a.add_client();
    auto reference=AudioTransport::decode(mem,p);
    assert(a.submit(h1,mem,p)==AudioTransport::Submit::ok&&a.mix()==reference);
    for(auto h:{h1,h2,h3})assert(a.submit(h,mem,p)==AudioTransport::Submit::ok);
    auto mixed=a.mix();for(unsigned i=0;i<mixed.size();++i)assert(mixed[i]==std::clamp(3*int(reference[i]),-32768,32767));
    assert(a.mix()==AudioTransport::Frame{});
    // A batched sink emits exactly the same block sequence as independent
    // single-block pulls, including uneven client queues and silence.
    AudioTransport b;assert(b.enable_manual_output()&&b.start());
    const auto b1=b.add_client(),b2=b.add_client(),b3=b.add_client();
    for(unsigned n=0;n<13;++n){
        for(auto [ha,hb]:{std::pair{h1,b1},std::pair{h2,b2},std::pair{h3,b3}}){
            unsigned count=(n+ha)%5;
            for(unsigned j=0;j<count;++j){
                assert(a.submit(ha,mem,p)==b.submit(hb,mem,p));
            }
        }
        auto batch=a.mix_batch();
        for(auto& block:batch)assert(block==b.mix());
    }
    assert(a.stats().batches==13&&a.submissions(h1)>1);
    for(unsigned j=0;j<AudioTransport::queue_limit;++j)assert(b.submit(b1,mem,p)==AudioTransport::Submit::ok);
    assert(!b.ready(b1)&&b.submit(b1,mem,p)==AudioTransport::Submit::full);
    (void)b.mix_batch();assert(b.queued(b1)==AudioTransport::queue_limit-AudioTransport::output_batch);
    assert(b.remove_client(b1)&&b.submissions(b1)==0);
    // 480 entirely empty ticks use one actual native silence buffer.
    // Submitted blocks always pass, including real silent PCM.
    AudioSinkCadence cadence;unsigned writes=0;
    for(unsigned i=0;i<480;++i)writes+=cadence.submit(0);
    assert(writes==1);
    assert(cadence.submit(1)&&cadence.submit(4)&&cadence.submit(0)&&!cadence.submit(0));
    assert(cadence.submit(1)&&cadence.submit(0));
    std::puts("AUDIO IDLE 480 empty batches -> 1 native silence submission; real queued blocks preserved");
    using Clock=std::chrono::steady_clock;
    uint32_t checksum=0;
    auto measure=[&](auto fun,unsigned count){
        auto start=Clock::now();for(unsigned n=0;n<count;++n)checksum+=fun(n);
        return std::chrono::duration<double,std::milli>(Clock::now()-start).count();
    };
    auto pcm_old=measure([&](unsigned n){return uint16_t(original(mem,p)[n&511]);},20000);
    auto pcm_new=measure([&](unsigned n){return uint16_t(AudioTransport::decode(mem,p)[n&511]);},20000);
    auto bit_old=measure([&](unsigned n){std::array<uint8_t,4096> out{};original_bits(out.data(),source.data(),n&7,12000,0);return out[n%1500];},20000);
    auto bit_new=measure([&](unsigned n){std::array<uint8_t,4096> out{};xma_copy_bits(out.data(),source.data(),n&7,12000,0);return out[n%1500];},20000);
    std::printf("PCM samples checked=%u, XMA two-packet cases=20000, fence rollover/mixer PASS\n",comparisons);
    std::printf("PCM reference=%.2fms current=%.2fms ratio=%.2fx; XMA per-bit=%.2fms byte-copy=%.2fms ratio=%.2fx checksum=%u\n",pcm_old,pcm_new,pcm_old/pcm_new,bit_old,bit_new,bit_old/bit_new,checksum);
}
